# One-shot build: fetch FFmpeg, configure, build Release.
# Needs Visual Studio 2022 (Desktop development with C++), CMake 3.20+ and Git.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
try {
    & (Join-Path $PSScriptRoot 'setup-deps.ps1')
    cmake -B build -G "Visual Studio 17 2022" -A x64
    if ($LASTEXITCODE) { throw 'CMake configure failed' }
    cmake --build build --config Release --parallel
    if ($LASTEXITCODE) { throw 'Build failed' }
    Write-Host "`nBuilt: $root\build\Release\LuniRemoteDesk.exe"
} finally {
    Pop-Location
}
