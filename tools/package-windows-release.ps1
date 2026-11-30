param(
    [Parameter(Mandatory = $true)][string]$CpuBuildDirectory,
    [Parameter(Mandatory = $true)][string]$HipBuildDirectory,
    [Parameter(Mandatory = $true)][string]$GuiPublishDirectory,
    [Parameter(Mandatory = $true)][string]$OutputDirectory,
    [string]$MinGWBin = 'C:\mingw64\bin'
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$cpuBuild = (Resolve-Path -LiteralPath $CpuBuildDirectory).Path
$hipBuild = (Resolve-Path -LiteralPath $HipBuildDirectory).Path
$guiBuild = (Resolve-Path -LiteralPath $GuiPublishDirectory).Path
$mingw = (Resolve-Path -LiteralPath $MinGWBin).Path
$output = [System.IO.Path]::GetFullPath($OutputDirectory)
$stage = Join-Path $env:TEMP ("r125-v014-package-" + [Guid]::NewGuid().ToString('N'))
$packages = Join-Path $stage 'packages'
$checks = Join-Path $stage 'extracted'
$runtimeNames = @('libgcc_s_seh-1.dll', 'libstdc++-6.dll', 'libwinpthread-1.dll')

function Copy-FinderRuntime([string]$Destination) {
    foreach ($name in $runtimeNames) {
        $source = Join-Path $mingw $name
        if (-not (Test-Path -LiteralPath $source)) { throw "MinGW runtime dependency missing: $source" }
        Copy-Item -LiteralPath $source -Destination $Destination
    }
}

function Add-StandaloneFiles([string]$Directory, [string]$EnginePath, [switch]$WithHip) {
    Copy-Item -LiteralPath $EnginePath -Destination (Join-Path $Directory 'r125_island_finder.exe')
    Copy-FinderRuntime $Directory
    New-Item -ItemType Directory -Path (Join-Path $Directory 'LICENSES') | Out-Null
    Copy-Item -LiteralPath (Join-Path $repo 'cubiomes\LICENSE') -Destination (Join-Path $Directory 'LICENSES\cubiomes-MIT.txt')
    if ($WithHip) {
        $backend = Join-Path $hipBuild 'r125_gpu_backend.dll'
        if (-not (Test-Path -LiteralPath $backend)) { throw "Fresh HIP backend DLL missing: $backend" }
        Copy-Item -LiteralPath $backend -Destination $Directory
        @'
R125 Extreme Hills Seed Finder — AMD HIP Windows x64

Requires a compatible AMD Radeon driver and AMD HIP runtime 7.1. This package
contains an AMD HIP backend built for gfx1101, including the backend DLL and
MinGW runtime dependencies. If initialization fails, install the supported
AMD runtime and driver before searching.

Example record hunt (empirical filter; can miss islands; every candidate is
rechecked by the exact verifier):
  r125_island_finder.exe 0 100000 8 5000 --threads 16 --record-hunt --scout-seeds 2048 --scout-min-high 16 --csv record.csv

Add --export-heightmaps to save real verified column-height preview CSVs.
Known result: seed 69130 has a verified island of 12,841 blocks.
Cubiomes license is included. The finder has no selected software license.
'@ | Set-Content -LiteralPath (Join-Path $Directory 'README.txt') -Encoding UTF8
    } else {
        @'
R125 Extreme Hills Seed Finder — CPU Windows x64

Usage:
  r125_island_finder.exe FIRST_SEED SEED_COUNT CHUNK_RADIUS [MIN_BLOCKS] [options]

Example:
  r125_island_finder.exe 69130 1 2 5000 --threads 4 --csv result.csv --export-heightmaps

Seeds are signed 64-bit values. Search targets Minecraft Java Release 1.2.5.
The radius scans chunks around origin; the finder exactly verifies reported
islands. Actual verified column heights are written to a companion preview
CSV when --export-heightmaps is supplied.

Known result: seed 69130 has a verified island of 12,841 blocks.
Cubiomes license is included. The finder has no selected software license.
'@ | Set-Content -LiteralPath (Join-Path $Directory 'README.txt') -Encoding UTF8
    }
}

try {
    foreach ($path in @(
        (Join-Path $cpuBuild 'r125_island_finder.exe'),
        (Join-Path $hipBuild 'r125_island_finder.exe'),
        (Join-Path $hipBuild 'r125_gpu_backend.dll'),
        (Join-Path $guiBuild 'R125SeedFinder.Gui.exe')
    )) { if (-not (Test-Path -LiteralPath $path)) { throw "Required freshly built release file missing: $path" } }

    $cpu = Join-Path $packages 'cpu'
    $hip = Join-Path $packages 'hip'
    $gui = Join-Path $packages 'gui'
    $guiCpu = Join-Path $gui 'Backends\CPU'
    $guiHip = Join-Path $gui 'Backends\AMD-HIP'
    New-Item -ItemType Directory -Path $packages -Force | Out-Null
    foreach ($directory in @($cpu, $hip, $guiCpu, $guiHip, (Join-Path $gui 'LICENSES'))) {
        New-Item -ItemType Directory -Path $directory -Force | Out-Null
    }

    Add-StandaloneFiles $cpu (Join-Path $cpuBuild 'r125_island_finder.exe')
    Add-StandaloneFiles $hip (Join-Path $hipBuild 'r125_island_finder.exe') -WithHip
    Copy-Item -LiteralPath (Join-Path $guiBuild 'R125SeedFinder.Gui.exe') -Destination $gui
    Add-StandaloneFiles $guiCpu (Join-Path $cpuBuild 'r125_island_finder.exe')
    Add-StandaloneFiles $guiHip (Join-Path $hipBuild 'r125_island_finder.exe') -WithHip
    Copy-Item -LiteralPath (Join-Path $repo 'cubiomes\LICENSE') -Destination (Join-Path $gui 'LICENSES\cubiomes-MIT.txt')
    @'
R125 Extreme Hills Seed Finder — Windows GUI

CPU and AMD HIP finder engines are bundled under Backends\CPU and
Backends\AMD-HIP. The dashboard selects the matching engine. AMD HIP requires
a compatible Radeon driver and AMD HIP runtime 7.1. NVIDIA CUDA is not included
as an operational backend.

The GUI can run CPU exhaustive searches and AMD HIP exhaustive-density or
record-hunt searches. Record hunt and coarse topology filtering are empirical
and may miss valid islands; retained candidates receive exact verification.
Completed batch CSVs and verified height-map previews are saved under
%LOCALAPPDATA%\R125ExtremeHillsSeedFinder\results.

Cubiomes license is in LICENSES. The finder has no selected software license.
AI-assisted coding was used in development.
'@ | Set-Content -LiteralPath (Join-Path $gui 'README.txt') -Encoding UTF8

    New-Item -ItemType Directory -Path $packages -Force | Out-Null
    $zipNames = @{
        cpu = 'R125ExtremeHillsSeedFinder-CPU-win-x64.zip'
        hip = 'R125ExtremeHillsSeedFinder-AMD-HIP-win-x64.zip'
        gui = 'R125ExtremeHillsSeedFinder-GUI-win-x64.zip'
    }
    foreach ($key in @('cpu', 'hip', 'gui')) {
        Compress-Archive -Path (Join-Path (Join-Path $packages $key) '*') -DestinationPath (Join-Path $packages $zipNames[$key])
    }

    New-Item -ItemType Directory -Path $checks | Out-Null
    foreach ($key in @('cpu', 'hip', 'gui')) {
        $destination = Join-Path $checks $key
        Expand-Archive -LiteralPath (Join-Path $packages $zipNames[$key]) -DestinationPath $destination
    }
    & (Join-Path $PSScriptRoot 'verify-release-compat.ps1') `
        -CpuDirectory (Join-Path $checks 'cpu') -HipDirectory (Join-Path $checks 'hip')
    & (Join-Path $PSScriptRoot 'verify-release-compat.ps1') `
        -CpuDirectory (Join-Path $checks 'gui\Backends\CPU') -HipDirectory (Join-Path $checks 'gui\Backends\AMD-HIP')

    New-Item -ItemType Directory -Path $output -Force | Out-Null
    foreach ($key in @('cpu', 'hip', 'gui')) {
        Copy-Item -LiteralPath (Join-Path $packages $zipNames[$key]) -Destination (Join-Path $output $zipNames[$key]) -Force
    }
    Write-Output "Release ZIPs packaged and compatibility-checked: $output"
}
finally {
    Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue
}
