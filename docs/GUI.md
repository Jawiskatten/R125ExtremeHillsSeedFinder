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

Select the matching `r125_island_finder.exe` in the dashboard. For HIP or CUDA,
put the selected backend's `r125_gpu_backend.dll` beside that executable.

The leaderboard reads verified rows from completed CSV batches and provides
seed and teleport command copy buttons. The GUI requests opt-in actual
per-column top heights and draws those data in the preview. The CLI default
does not collect this extra data.
