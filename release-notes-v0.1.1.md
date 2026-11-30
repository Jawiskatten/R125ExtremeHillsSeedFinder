## 0.1.1 Windows x64

This update fixes exhaustive-mode verification statistics in the dashboard and includes the upstream cubiomes MIT notice in each Windows ZIP.

Assets: CPU exhaustive finder, AMD HIP finder, and self-contained GUI with the CPU engine. The AMD HIP build was exercised on the RX 7800 XT. CUDA source remains experimental and no CUDA binary is attached because nvcc and NVIDIA hardware are unavailable on the build host.

Record hunt is empirical and can miss valid islands; each retained candidate receives exact CPU verification. The dashboard stores completed CSV batches under LocalAppData and plots opt-in verified per-column heights.

The finder application has no selected software license. Cubiomes retains its upstream MIT license and attribution. AI-assisted coding was used in development.
