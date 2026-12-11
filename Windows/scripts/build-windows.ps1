param(
    [ValidateSet('win-x64', 'win-arm64')]
    [string[]]$Runtime
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$explicit = $PSBoundParameters.ContainsKey('Runtime')
if (-not $explicit) {
    $Runtime = @('win-x64', 'win-arm64')
}

function Test-MsvcArm64 {
    $vsBase = "${env:ProgramFiles}\Microsoft Visual Studio\2022"
    if (-not (Test-Path $vsBase)) { return $false }
    $found = Get-ChildItem -Path $vsBase -Filter "cl.exe" -Recurse -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -match '\\arm64\\cl\.exe$' }
    return ($null -ne $found)
}

foreach ($rid in $Runtime) {
    $arch = if ($rid -eq 'win-arm64') { 'ARM64' } else { 'x64' }
    if ($rid -eq 'win-arm64' -and -not (Test-MsvcArm64)) {
        if ($explicit) {
            throw "MSVC ARM64 build tools are not installed. Install the C++ ARM64 build tools component in Visual Studio Installer."
        }
        Write-Warning "Skipping win-arm64: MSVC ARM64 cross-compiler is not installed on this machine."
        continue
    }

    $buildDir = Join-Path $root ".build\cmake-$rid"
    $outputDir = Join-Path $root ".build\Luqri-$rid"
    New-Item -ItemType Directory -Path $buildDir -Force | Out-Null
    New-Item -ItemType Directory -Path $outputDir -Force | Out-Null

    cmake -S $root -B $buildDir -A $arch | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed for $rid ($LASTEXITCODE)." }

    cmake --build $buildDir --config Release --parallel | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "Luqri native build failed for $rid ($LASTEXITCODE)." }

    $builtExe = Join-Path $buildDir "Release\Luqri.exe"
    if (-not (Test-Path $builtExe)) {
        $builtExe = Join-Path $buildDir "Luqri.exe"
    }

    Get-ChildItem -Path $outputDir -Force -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force
    Copy-Item -LiteralPath $builtExe -Destination (Join-Path $outputDir 'Luqri.exe') -Force
    Copy-Item -LiteralPath (Join-Path $root 'Lucide-LICENSE.txt') -Destination (Join-Path $outputDir 'Lucide-LICENSE.txt') -Force
    Write-Output (Join-Path $outputDir 'Luqri.exe')
}
