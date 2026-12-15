param(
    [string]$BuildDir = "build",
    [string]$DistDir = "dist\Lyrx-portable-x64",
    [switch]$SkipTests
)

$ErrorActionPreference = "Stop"

function Resolve-Tool([string]$Name, [string[]]$FallbackPaths) {
    $cmd = Get-Command $Name -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    foreach ($p in $FallbackPaths) {
        if (Test-Path $p) { return $p }
    }
    throw "Required tool '$Name' was not found on PATH or standard install locations."
}

$cmake = Resolve-Tool "cmake" @("C:\Program Files\CMake\bin\cmake.exe")
$ctest = Resolve-Tool "ctest" @("C:\Program Files\CMake\bin\ctest.exe")

Write-Host "==> Configuring Lyrx (x64, static /MT Release)..."
& $cmake -B $BuildDir -G "Visual Studio 17 2022" -A x64
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "==> Building Lyrx Release (x64 /MT, /W4 /WX)..."
& $cmake --build $BuildDir --config Release --parallel
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if (-not $SkipTests) {
    Write-Host "==> Running Release CTest suite..."
    & $ctest --test-dir $BuildDir -C Release --output-on-failure
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

$exePath = Join-Path $BuildDir "Release\Lyrx.exe"
if (-not (Test-Path $exePath)) {
    throw "Release executable not found at $exePath"
}

Write-Host "==> Staging portable package at $DistDir..."
if (Test-Path $DistDir) {
    Remove-Item -Path $DistDir -Recurse -Force
}
New-Item -ItemType Directory -Path $DistDir -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $DistDir "data\local_lyrics") -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $DistDir "data\cache") -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $DistDir "data\logs") -Force | Out-Null

Copy-Item -Path $exePath -Destination (Join-Path $DistDir "Lyrx.exe") -Force
New-Item -ItemType File -Path (Join-Path $DistDir "portable") -Force | Out-Null

$zipPath = "$DistDir.zip"
if (Test-Path $zipPath) {
    Remove-Item -Path $zipPath -Force
}
Compress-Archive -Path (Join-Path $DistDir "*") -DestinationPath $zipPath -CompressionLevel Optimal

$exeSizeMb = [Math]::Round((Get-Item (Join-Path $DistDir "Lyrx.exe")).Length / 1MB, 2)
Write-Host "==> Portable Release build ready: $DistDir\Lyrx.exe ($exeSizeMb MB) & $zipPath"
