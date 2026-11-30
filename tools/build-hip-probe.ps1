param([string]$Configuration = 'Release')
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$hipcc = 'C:\Program Files\AMD\ROCm\7.1\bin\hipcc.exe'
if (-not (Test-Path -LiteralPath $hipcc)) { throw 'HIP SDK 7.1 was not found at C:\Program Files\AMD\ROCm\7.1. Install the official AMD HIP SDK or update $hipcc in this script.' }
$outDir = Join-Path $root 'build'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
$source = Join-Path $root 'gpu\hip_probe.hip.cpp'
$output = Join-Path $outDir 'r125_hip_probe.exe'
& $hipcc $source -O3 --offload-arch=gfx1101 -ffp-contract=off -o $output
if ($LASTEXITCODE -ne 0) { throw 'HIP probe compilation failed.' }
& $output
if ($LASTEXITCODE -ne 0) { throw 'HIP probe execution failed.' }
