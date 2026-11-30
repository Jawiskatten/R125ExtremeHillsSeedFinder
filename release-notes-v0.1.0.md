## 0.1.0 Windows x64

This initial release provides a CPU exhaustive finder, an AMD HIP build tested on an RX 7800 XT, and a self-contained Windows dashboard bundled with the CPU finder.

The dashboard supports CPU exhaustive searches, AMD HIP exhaustive density generation or empirical record-hunt, stop controls, completed-batch recovery, CSV output, seed/teleport copying, and verified per-column height-map previews.

Record hunt is an empirical filter and can miss valid islands. Every retained candidate is rechecked by the exact CPU terrain and connectivity verifier.

### CUDA status

CUDA source and an optional CMake target are included, but CUDA was not compiled or runtime-tested because this development PC has no nvcc or NVIDIA device. No CUDA ZIP is attached. Treat the backend as experimental until it is compiled and checked on NVIDIA hardware.

### Runtime requirements

The CPU and GUI packages include the MinGW runtime DLLs used by the build. The AMD package needs a compatible AMD driver and HIP runtime 7.1; the driver/runtime are not bundled. The GUI package is self-contained for .NET and includes the CPU finder.

The finder application has no selected software license. The vendored cubiomes dependency retains its MIT license and attribution. AI-assisted coding was used during development.
