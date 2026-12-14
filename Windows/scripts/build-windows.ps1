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

function Resolve-VisualStudioInfo {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $installPath = $null
    $majorVersion = $null

    if (Test-Path -LiteralPath $vswhere) {
        $installPath = (& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null | Select-Object -First 1)
        if (-not $installPath) {
            $installPath = (& $vswhere -latest -products * -property installationPath 2>$null | Select-Object -First 1)
        }
        $ver = (& $vswhere -latest -products * -property installationVersion 2>$null | Select-Object -First 1)
        if ($ver -match '^(\d+)\.') {
            $majorVersion = [int]$Matches[1]
        }
    }

    if (-not $installPath) {
        $fallback = "${env:ProgramFiles}\Microsoft Visual Studio\2022"
        if (Test-Path -LiteralPath $fallback) {
            $edition = Get-ChildItem -LiteralPath $fallback -Directory -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($edition) {
                $installPath = $edition.FullName
                $majorVersion = 17
            }
        }
    }

    $generator = switch ($majorVersion) {
        18 { 'Visual Studio 18 2026' }
        17 { 'Visual Studio 17 2022' }
        16 { 'Visual Studio 16 2019' }
        default { $null }
    }

    return [PSCustomObject]@{
        InstallPath = $installPath
        Generator   = $generator
    }
}

$vsInfo = Resolve-VisualStudioInfo

function Test-MsvcArm64 {
    if (-not $vsInfo.InstallPath -or -not (Test-Path -LiteralPath $vsInfo.InstallPath)) {
        return $false
    }
    $msvcRoot = Join-Path $vsInfo.InstallPath 'VC\Tools\MSVC'
    if (-not (Test-Path -LiteralPath $msvcRoot)) {
        return $false
    }
    $found = Get-ChildItem -LiteralPath $msvcRoot -Filter 'cl.exe' -Recurse -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -match '\\bin\\Host[^\\]+\\arm64\\cl\.exe$' }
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
    $migrateOutputDir = Join-Path $root ".build\Luqri-Migrate-$rid"
    New-Item -ItemType Directory -Path $buildDir -Force | Out-Null
    New-Item -ItemType Directory -Path $outputDir -Force | Out-Null
    New-Item -ItemType Directory -Path $migrateOutputDir -Force | Out-Null

    $cmakeArgs = @('-S', $root, '-B', $buildDir)
    if ($vsInfo.Generator) {
        $cmakeArgs += @('-G', $vsInfo.Generator)
    }
    $cmakeArgs += @('-A', $arch)

    & cmake @cmakeArgs | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed for $rid ($LASTEXITCODE)." }

    foreach ($lockedCandidate in @(
        (Join-Path $buildDir "Release\Luqri.exe"),
        (Join-Path $outputDir "Luqri.exe"),
        (Join-Path $buildDir "Release\Luqri-Migrate.exe"),
        (Join-Path $migrateOutputDir "Luqri-Migrate.exe")
    )) {
        $candLeaf = Split-Path -Leaf $lockedCandidate
        Get-ChildItem -Path (Split-Path -Parent $lockedCandidate) -Filter "$candLeaf.*.old" -Force -ErrorAction SilentlyContinue |
            Remove-Item -Force -ErrorAction SilentlyContinue
        if (Test-Path -LiteralPath $lockedCandidate) {
            try {
                $probe = [IO.File]::Open($lockedCandidate, 'Open', 'ReadWrite', 'None')
                $probe.Close()
            } catch {
                $retired = "$lockedCandidate.$([DateTime]::UtcNow.Ticks).old"
                Move-Item -LiteralPath $lockedCandidate -Destination $retired -Force
            }
        }
    }

    & cmake --build $buildDir --config Release --parallel | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "Luqri native build failed for $rid ($LASTEXITCODE)." }

    $builtExe = Join-Path $buildDir "Release\Luqri.exe"
    if (-not (Test-Path -LiteralPath $builtExe)) {
        $builtExe = Join-Path $buildDir "Luqri.exe"
    }
    if (-not (Test-Path -LiteralPath $builtExe)) {
        throw "Expected built executable was not found at $builtExe."
    }

    $builtMigrateExe = Join-Path $buildDir "Release\Luqri-Migrate.exe"
    if (-not (Test-Path -LiteralPath $builtMigrateExe)) {
        $builtMigrateExe = Join-Path $buildDir "Luqri-Migrate.exe"
    }
    if (-not (Test-Path -LiteralPath $builtMigrateExe)) {
        throw "Expected migration tool executable was not found at $builtMigrateExe."
    }

    Get-ChildItem -Path $outputDir -Force -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -notlike "Luqri.exe.*.old" } |
        Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
    Copy-Item -LiteralPath $builtExe -Destination (Join-Path $outputDir 'Luqri.exe') -Force
    Copy-Item -LiteralPath (Join-Path $root 'Lucide-LICENSE.txt') -Destination (Join-Path $outputDir 'Lucide-LICENSE.txt') -Force

    Get-ChildItem -Path $migrateOutputDir -Force -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -notlike "Luqri-Migrate.exe.*.old" } |
        Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
    Copy-Item -LiteralPath $builtMigrateExe -Destination (Join-Path $migrateOutputDir 'Luqri-Migrate.exe') -Force

    Write-Output (Join-Path $outputDir 'Luqri.exe')
}
