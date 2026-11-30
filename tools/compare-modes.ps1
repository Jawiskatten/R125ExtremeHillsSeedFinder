param(
    [UInt64]$FirstSeed = 0,
    [UInt64]$SeedCount = 1000,
    [int]$Radius = 2,
    [UInt64]$MinBlocks = 20,
    [int]$Threads = 20
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root 'build'
$reference = Join-Path $build 'r125_island_finder_reference.exe'
$accelerated = Join-Path $build 'r125_island_finder.exe'
if (-not (Test-Path -LiteralPath $reference) -or -not (Test-Path -LiteralPath $accelerated)) {
    throw 'Build both executables first with build.ps1.'
}
$referenceCsv = Join-Path $build 'differential-reference.csv'
$acceleratedCsv = Join-Path $build 'differential-accelerated.csv'
& $reference $FirstSeed $SeedCount $Radius $MinBlocks --threads $Threads --top 100000 --csv $referenceCsv --checkpoint-every 0
if ($LASTEXITCODE -ne 0) { throw 'Reference search failed.' }
& $accelerated $FirstSeed $SeedCount $Radius $MinBlocks --threads $Threads --top 100000 --csv $acceleratedCsv --checkpoint-every 0
if ($LASTEXITCODE -ne 0) { throw 'Accelerated search failed.' }
$fields = 'seed','total_blocks','min_x','min_y','min_z','max_x','max_y','max_z','horizontal_footprint','vertical_thickness','min_ground_separation','chunks_occupied','component_x','component_y','component_z'
$a = Import-Csv $referenceCsv | Select-Object $fields | ConvertTo-Csv -NoTypeInformation
$b = Import-Csv $acceleratedCsv | Select-Object $fields | ConvertTo-Csv -NoTypeInformation
$difference = Compare-Object $a $b
if ($difference) {
    $difference | Format-Table
    throw 'Differential search failed: physical island records differ.'
}
Write-Host "PASS: $SeedCount seeds produced identical physical island records."
