param(
    [ValidateSet('win-x64', 'win-arm64')]
    [string[]]$Runtime = @('win-x64', 'win-arm64'),
    [string]$Compiler = 'ISCC.exe',
    [string]$OutputDir = '',
    [switch]$PortableOnly,
    [switch]$KeepIntermediates,
    [switch]$Manifest,
    [string]$MacOsDmg = ''
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$definition = Join-Path $root 'Luqri.iss'
$defaultOutRoot = Join-Path $root '.build'
$outRoot = if ($OutputDir) { $OutputDir } else { $defaultOutRoot }
New-Item -ItemType Directory -Path $outRoot -Force | Out-Null

$iscc = $null
if (-not $PortableOnly) {
    $machinePath = [Environment]::GetEnvironmentVariable('Path', 'Machine')
    $userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
    $env:Path = "$machinePath;$userPath;$env:Path"

    $cmd = Get-Command -Name $Compiler -CommandType Application -ErrorAction SilentlyContinue
    if ($cmd) {
        $iscc = $cmd.Source
    } else {
        $candidates = @(
            (Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe'),
            (Join-Path ${env:ProgramFiles(x86)} 'Inno Setup 6\ISCC.exe'),
            (Join-Path $env:ProgramFiles 'Inno Setup 6\ISCC.exe')
        )
        $iscc = $candidates | Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
        if (-not $iscc) {
            throw "Inno Setup compiler '$Compiler' was not found in PATH or standard install locations (pass -PortableOnly to build portable exe only)."
        }
    }
}

$buildScript = Join-Path $PSScriptRoot 'build-windows.ps1'
$buildParams = @{ Runtime = $Runtime }
if (-not $KeepIntermediates) {
    $buildParams['CleanIntermediates'] = $true
}
$builtExes = @(& $buildScript @buildParams)

$detectedVersion = $null
$setupPackages = [ordered]@{}
$keptFiles = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)

for ($idx = 0; $idx -lt $builtExes.Count; $idx++) {
    $exe = $builtExes[$idx]
    if (-not $exe -or -not (Test-Path -LiteralPath $exe)) { continue }

    $exeName = Split-Path -Leaf $exe
    $architecture = if ($exeName -match '-Windows-(x64|arm64)\.exe$') {
        $Matches[1]
    } else {
        $Runtime[$idx].Substring(4)
    }

    $destExe = Join-Path $outRoot $exeName
    if ([IO.Path]::GetFullPath($exe) -ne [IO.Path]::GetFullPath($destExe)) {
        Copy-Item -LiteralPath $exe -Destination $destExe -Force
        $exe = $destExe
    }

    [void]$keptFiles.Add(([IO.Path]::GetFullPath($exe)))

    $fileVersion = [Diagnostics.FileVersionInfo]::GetVersionInfo($exe)
    $version = '{0}.{1}.{2}' -f $fileVersion.FileMajorPart, $fileVersion.FileMinorPart, $fileVersion.FileBuildPart
    if (-not $detectedVersion) {
        $detectedVersion = $version
    } elseif ($detectedVersion -ne $version) {
        throw "Version mismatch across architectures: $detectedVersion vs $version."
    }

    Write-Output $exe

    if (-not $PortableOnly -and $iscc) {
        $setupName = "Luqri-Setup-Windows-$architecture.exe"
        $installer = Join-Path $outRoot $setupName
        Remove-Item -LiteralPath $installer -Force -ErrorAction SilentlyContinue

        & $iscc /Qp "/DArchitecture=$architecture" "/DVersion=$version" "/DExePath=$exe" "/O$outRoot" $definition
        if ($LASTEXITCODE -ne 0) { throw "Luqri installer build failed for $architecture ($LASTEXITCODE)." }

        [void]$keptFiles.Add(([IO.Path]::GetFullPath($installer)))
        $setupHash = (Get-FileHash -LiteralPath $installer -Algorithm SHA256).Hash.ToLowerInvariant()
        $setupSize = [int64](Get-Item -LiteralPath $installer).Length
        $setupPackages[$setupName] = [ordered]@{
            sha256 = $setupHash
            size   = $setupSize
        }
        Write-Output $installer
    }
}

if ($Manifest) {
    if (-not $detectedVersion) {
        throw 'Cannot generate latest.json: no executables were built.'
    }
    if (-not $setupPackages.Contains('Luqri-Setup-Windows-x64.exe') -or
        -not $setupPackages.Contains('Luqri-Setup-Windows-arm64.exe')) {
        throw 'Cannot generate v2 latest.json: both x64 and arm64 Setup installers are required.'
    }
    if (-not $MacOsDmg -or -not (Test-Path -LiteralPath $MacOsDmg)) {
        throw 'Cannot generate v2 latest.json: provide -MacOsDmg pointing to the signed Luqri-macOS-arm64.dmg.'
    }

    $macHash = (Get-FileHash -LiteralPath $MacOsDmg -Algorithm SHA256).Hash.ToLowerInvariant()
    $macSize = [int64](Get-Item -LiteralPath $MacOsDmg).Length

    $manifestObj = [ordered]@{
        schemaVersion = 2
        version       = $detectedVersion
        packages      = [ordered]@{
            'Luqri-macOS-arm64.dmg'         = [ordered]@{ sha256 = $macHash; size = $macSize }
            'Luqri-Setup-Windows-x64.exe'   = $setupPackages['Luqri-Setup-Windows-x64.exe']
            'Luqri-Setup-Windows-arm64.exe' = $setupPackages['Luqri-Setup-Windows-arm64.exe']
        }
    }

    $manifestJson = ($manifestObj | ConvertTo-Json -Depth 6).Replace("`r`n", "`n") + "`n"
    $latestJsonPath = Join-Path $outRoot 'latest.json'
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [IO.File]::WriteAllText($latestJsonPath, $manifestJson, $utf8NoBom)
    [void]$keptFiles.Add(([IO.Path]::GetFullPath($latestJsonPath)))
    Write-Output $latestJsonPath
}

if (-not $KeepIntermediates -and ([IO.Path]::GetFullPath($outRoot) -eq [IO.Path]::GetFullPath($defaultOutRoot))) {
    $normOutPrefix = ([IO.Path]::GetFullPath($outRoot)).TrimEnd('\') + '\'
    Get-Process -Name 'Luqri*' -ErrorAction SilentlyContinue | ForEach-Object {
        $proc = $_
        $procPath = $null
        try { $procPath = $proc.MainModule.FileName } catch {}
        if ($procPath -and
            $procPath.StartsWith($normOutPrefix, [StringComparison]::OrdinalIgnoreCase) -and
            -not $keptFiles.Contains(([IO.Path]::GetFullPath($procPath)))) {
            Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
            try { $proc.WaitForExit(3000) | Out-Null } catch {}
        }
    }

    Get-ChildItem -LiteralPath $outRoot -Force -ErrorAction SilentlyContinue | ForEach-Object {
        $full = [IO.Path]::GetFullPath($_.FullName)
        if (-not $keptFiles.Contains($full)) {
            Remove-Item -LiteralPath $_.FullName -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}
