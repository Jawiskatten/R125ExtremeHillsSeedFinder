# NVIDIA CUDA backend status

The CUDA target uses the same GPU kernel source, data structures, Java RNG,
noise initialization, density scout, rescue, and coarse topology code as AMD
HIP. A thin runtime adapter maps HIP runtime calls and launches to the CUDA
runtime. The CLI loads either backend from `r125_gpu_backend.dll`, so build
directories for the two backends must remain separate.

Build with the NVIDIA CUDA Toolkit installed:

```powershell
cmake -S . -B build-cuda -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DR125_BUILD_CUDA_BACKEND=ON -DR125_CUDA_ARCHITECTURES="75;86;89"
cmake --build build-cuda --target r125_island_finder r125_cuda_backend
```

The default architecture list is configurable. Use values supported by the
installed Toolkit and the target NVIDIA GPU. Place `r125_gpu_backend.dll` next
to `r125_island_finder.exe`; run the GPU density vector tests and the known
seed comparison before relying on the backend.

**Status: experimental and unverified.** This development machine has an AMD
Radeon RX 7800 XT and no `nvcc` or NVIDIA runtime/device. CUDA compilation,
bitwise GPU/CPU comparisons, and runtime behavior have not been validated on
NVIDIA hardware. Do not treat the CUDA DLL as a release artifact until those
checks pass.
