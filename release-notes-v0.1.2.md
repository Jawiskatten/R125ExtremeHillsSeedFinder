## 0.1.2 Windows x64

Fixed a confirmed dashboard startup crash. Split-container minimum sizes and divider position are now applied after the control has a real client width, recalculated on resize, and scaled for the current DPI.

The packaged GUI executable was tested from a clean extracted directory: it remained running, displayed a visible window titled “Extreme Hills | Seed Finder”, and exited normally after the window was closed. The CPU finder remains included beside the GUI and is the default executable path.

Only the GUI ZIP changed from v0.1.1. The CPU-only and AMD HIP ZIPs are retained unchanged. CUDA remains experimental and is not included because it has not been compiled or tested on NVIDIA hardware.
