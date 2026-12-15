param(
    [ValidateSet('win-x64', 'win-arm64')]
    [string]$Runtime,
    [switch]$KeepIntermediates
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$outRoot = Join-Path $root '.build'
New-Item -ItemType Directory -Path $outRoot -Force | Out-Null

if (-not $PSBoundParameters.ContainsKey('Runtime')) {
    $Runtime = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { 'win-arm64' } else { 'win-x64' }
}

$arch = if ($Runtime -eq 'win-arm64') { 'ARM64' } else { 'x64' }
$archLower = $Runtime.Substring(4)
$buildDir = Join-Path $outRoot "cmake-migrate-$Runtime"
New-Item -ItemType Directory -Path $buildDir -Force | Out-Null

& cmake -S $root -B $buildDir -A $arch | Out-Host
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed for LuqriMigrate ($LASTEXITCODE)." }

& cmake --build $buildDir --target LuqriMigrate --config Release --parallel | Out-Host
if ($LASTEXITCODE -ne 0) { throw "LuqriMigrate build failed ($LASTEXITCODE)." }

$builtExe = Join-Path $buildDir 'Release\Luqri-Migrate.exe'
if (-not (Test-Path -LiteralPath $builtExe)) {
    $builtExe = Join-Path $buildDir 'Luqri-Migrate.exe'
}
if (-not (Test-Path -LiteralPath $builtExe)) {
    throw "Expected Luqri-Migrate.exe was not found at $builtExe."
}

$finalExe = Join-Path $outRoot "Luqri-Migrate-$archLower.exe"
Copy-Item -LiteralPath $builtExe -Destination $finalExe -Force

if (-not $KeepIntermediates) {
    Remove-Item -LiteralPath $buildDir -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Output $finalExe
