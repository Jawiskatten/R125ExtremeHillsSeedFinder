param([int]$Count = 8192)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$hipcc = 'C:\Program Files\AMD\ROCm\7.1\bin\hipcc.exe'
if (-not (Test-Path -LiteralPath $hipcc)) { throw 'HIP SDK 7.1 was not found at C:\Program Files\AMD\ROCm\7.1.' }
$outDir = Join-Path $root 'build'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
$source = Join-Path $root 'gpu\r125_selector_noise.hip.cpp'
$output = Join-Path $outDir 'r125_hip_selector.exe'
& $hipcc $source -O3 --offload-arch=gfx1101 -ffp-contract=off -o $output
if ($LASTEXITCODE -ne 0) { throw 'HIP selector compilation failed.' }
$backend = Join-Path $outDir 'r125_gpu_backend.dll'
& $hipcc $source -O3 --offload-arch=gfx1101 -ffp-contract=off -DR125_GPU_BACKEND=1 -shared -o $backend
if ($LASTEXITCODE -ne 0) { throw 'HIP density backend compilation failed.' }
& $output $Count
if ($LASTEXITCODE -ne 0) { throw 'HIP selector validation failed.' }
