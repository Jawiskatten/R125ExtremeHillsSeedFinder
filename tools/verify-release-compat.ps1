param(
    [Parameter(Mandatory = $true)][string]$CpuDirectory,
    [Parameter(Mandatory = $true)][string]$HipDirectory,
    [ValidateRange(10, 600)][int]$TimeoutSeconds = 180
)

$ErrorActionPreference = 'Stop'

function ConvertTo-WindowsArgument([string]$Value) {
    if ($Value.Length -gt 0 -and $Value -notmatch '[\s"]') { return $Value }
    $builder = New-Object System.Text.StringBuilder
    [void]$builder.Append('"')
    $slashes = 0
    foreach ($ch in $Value.ToCharArray()) {
        if ($ch -eq '\') { $slashes++; continue }
        if ($ch -eq '"') {
            [void]$builder.Append(('\' * (2 * $slashes + 1)) + '"')
            $slashes = 0
            continue
        }
        if ($slashes) { [void]$builder.Append('\' * $slashes); $slashes = 0 }
        [void]$builder.Append($ch)
    }
    if ($slashes) { [void]$builder.Append('\' * (2 * $slashes)) }
    [void]$builder.Append('"')
    return $builder.ToString()
}

function Invoke-PackagedFinder([string]$Name, [string]$Directory, [string[]]$Arguments, [string]$CsvPath) {
    $exe = Join-Path $Directory 'r125_island_finder.exe'
    if (-not (Test-Path -LiteralPath $exe)) { throw "$Name package is missing $exe" }
    if ($Name -eq 'HIP' -and -not (Test-Path -LiteralPath (Join-Path $Directory 'r125_gpu_backend.dll'))) {
        throw 'HIP package is missing r125_gpu_backend.dll.'
    }

    $allArgs = @('69130', '1', '2', '5000', '--threads', '4', '--top', '20', '--csv', $CsvPath, '--quiet', '--export-heightmaps') + $Arguments
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.WorkingDirectory = $Directory
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.Arguments = (($allArgs | ForEach-Object { ConvertTo-WindowsArgument ([string]$_) }) -join ' ')
    if ($Name -eq 'HIP') {
        $hipRuntime = Join-Path $env:ProgramFiles 'AMD\ROCm\7.1\bin'
        if (Test-Path -LiteralPath (Join-Path $hipRuntime 'amdhip64_7.dll')) {
            $psi.EnvironmentVariables['PATH'] = "$hipRuntime;$env:PATH"
        }
    }

    $process = New-Object System.Diagnostics.Process
    $process.StartInfo = $psi
    try {
        if (-not $process.Start()) { throw "$Name worker could not start." }
        $stdoutTask = $process.StandardOutput.ReadToEndAsync()
        $stderrTask = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit($TimeoutSeconds * 1000)) {
            try { $process.Kill() } catch { }
            $process.WaitForExit()
            throw "$Name worker exceeded the $TimeoutSeconds second compatibility-check timeout."
        }
        $stdout = $stdoutTask.GetAwaiter().GetResult()
        $stderr = $stderrTask.GetAwaiter().GetResult()
        if ($process.ExitCode -ne 0) {
            throw "$Name packaged finder rejected GUI arguments or failed (exit $($process.ExitCode)).`n$stderr`n$stdout"
        }
        if (-not (Test-Path -LiteralPath $CsvPath)) { throw "$Name worker exited successfully without its CSV." }
        $result = Import-Csv -LiteralPath $CsvPath | Where-Object { $_.seed -eq '69130' } | Select-Object -First 1
        if (-not $result -or [UInt64]$result.total_blocks -ne 12841) {
            throw "$Name packaged finder returned the wrong known-seed result. Output:`n$stdout`n$stderr"
        }
        $preview = "$CsvPath.preview.69130.44.94.8.csv"
        if (-not (Test-Path -LiteralPath $preview) -or (Get-Item -LiteralPath $preview).Length -le 8) {
            throw "$Name packaged finder did not export a nonempty verified preview CSV."
        }
        $previewRows = (Get-Content -LiteralPath $preview | Measure-Object -Line).Lines
        if ($previewRows -lt 2) { throw "$Name height-map preview contains no island columns." }
        Write-Output "PASS $Name package: seed=69130 blocks=12841 preview_rows=$($previewRows - 1)"
    }
    finally {
        $process.Dispose()
    }
}

$cpuDir = (Resolve-Path -LiteralPath $CpuDirectory).Path
$hipDir = (Resolve-Path -LiteralPath $HipDirectory).Path
$testRoot = Join-Path $env:TEMP ("r125-package-compat-" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $testRoot | Out-Null
try {
    $cpuCsv = Join-Path $testRoot 'cpu.csv'
    Invoke-PackagedFinder 'CPU' $cpuDir @() $cpuCsv
    $hipCsv = Join-Path $testRoot 'hip.csv'
    Invoke-PackagedFinder 'HIP' $hipDir @('--gpu-density', '--record-hunt', '--scout-seeds', '1', '--scout-min-high', '1') $hipCsv
}
finally {
    Remove-Item -LiteralPath $testRoot -Recurse -Force -ErrorAction SilentlyContinue
}
