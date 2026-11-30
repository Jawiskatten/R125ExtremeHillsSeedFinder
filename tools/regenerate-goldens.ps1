param(
    [string]$ReferenceRoot = "$PSScriptRoot\..\reference\upstream-r125"
)

$ErrorActionPreference = 'Stop'
$projectRoot = (Resolve-Path "$PSScriptRoot\..").Path
$referenceRoot = (Resolve-Path $ReferenceRoot).Path

Push-Location $referenceRoot
try {
    & .\gradlew.bat :shared:compileJava --no-daemon
    if ($LASTEXITCODE -ne 0) { throw "The historical Java source build failed." }
} finally {
    Pop-Location
}

$classes = Join-Path $referenceRoot 'shared\build\classes\java\main'
$resources = Join-Path $referenceRoot 'client\src\main\resources'
$fastutil = Get-ChildItem -Path "$env:USERPROFILE\.gradle\caches\modules-2\files-2.1\it.unimi.dsi\fastutil\8.5.12" -Filter 'fastutil-8.5.12.jar' -Recurse | Select-Object -First 1
if (-not $fastutil) { throw 'Gradle did not resolve fastutil 8.5.12.' }
$classpath = "$classes;$resources;$($fastutil.FullName)"
$oracleOut = Join-Path $projectRoot 'build\java-oracle'
New-Item -ItemType Directory -Force $oracleOut | Out-Null

& javac -cp $classpath -d $oracleOut (Join-Path $projectRoot 'tests\java\R125Oracle.java')
if ($LASTEXITCODE -ne 0) { throw "The Java oracle failed to compile." }

& java -cp "$oracleOut;$classpath" R125Oracle
if ($LASTEXITCODE -ne 0) { throw "The Java oracle failed." }
