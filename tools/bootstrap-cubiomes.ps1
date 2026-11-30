$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..").Path
$destination = Join-Path $root 'cubiomes'
$revision = (Get-Content -Raw (Join-Path $root 'cubiomes.commit')).Trim()

if (-not (Test-Path -LiteralPath (Join-Path $destination '.git'))) {
    if (Test-Path -LiteralPath $destination) {
        throw "cubiomes exists but is not a Git checkout: $destination"
    }
    & git clone https://github.com/Cubitect/cubiomes.git $destination
    if ($LASTEXITCODE -ne 0) { throw 'Could not clone cubiomes.' }
}

& git -C $destination fetch origin $revision --depth 1
if ($LASTEXITCODE -ne 0) { throw "Could not fetch cubiomes revision $revision." }
& git -C $destination checkout --detach $revision
if ($LASTEXITCODE -ne 0) { throw "Could not check out cubiomes revision $revision." }

Write-Host "cubiomes is pinned at $revision"
