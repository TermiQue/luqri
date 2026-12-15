param(
    [ValidateSet('win-x64', 'win-arm64')]
    [string[]]$Runtime,
    [string]$Compiler = 'ISCC.exe',
    [switch]$PortableOnly,
    [switch]$KeepIntermediates,
    [switch]$Manifest,
    [string]$RepoUrl = 'https://github.com/TermiQue/luqri',
    [string]$Tag = '',
    [string]$Notes = '',
    [string]$MinSupportedVersion = '1.0.0'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$definition = Join-Path $root 'Luqri.iss'
$outRoot = Join-Path $root '.build'
New-Item -ItemType Directory -Path $outRoot -Force | Out-Null

$explicitRuntime = $PSBoundParameters.ContainsKey('Runtime')
if (-not $explicitRuntime) {
    $Runtime = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { @('win-arm64') } else { @('win-x64') }
}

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

$cleanRepoUrl = $RepoUrl.TrimEnd('/')
$detectedVersion = $null
$windowsArchMap = [ordered]@{}
$keptFiles = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)

for ($idx = 0; $idx -lt $builtExes.Count; $idx++) {
    $exe = $builtExes[$idx]
    if (-not $exe -or -not (Test-Path -LiteralPath $exe)) { continue }

    $exeName = Split-Path -Leaf $exe
    $architecture = if ($exeName -match '-(x64|arm64)\.exe$') {
        $Matches[1]
    } else {
        $Runtime[$idx].Substring(4)
    }

    [void]$keptFiles.Add(([IO.Path]::GetFullPath($exe)))

    $fileVersion = [Diagnostics.FileVersionInfo]::GetVersionInfo($exe)
    $version = '{0}.{1}.{2}' -f $fileVersion.FileMajorPart, $fileVersion.FileMinorPart, $fileVersion.FileBuildPart
    if (-not $detectedVersion) { $detectedVersion = $version }

    $effectiveTag = if ($Tag) { $Tag } else { "v$version" }
    $portableHash = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLowerInvariant()
    $portableSize = (Get-Item -LiteralPath $exe).Length
    Write-Output $exe

    $archEntry = [ordered]@{
        portable = [ordered]@{
            url    = "$cleanRepoUrl/releases/download/$effectiveTag/$exeName"
            sha256 = $portableHash
            size   = [int64]$portableSize
        }
    }

    if (-not $PortableOnly -and $iscc) {
        $setupName = "Luqri-Setup-$architecture.exe"
        $installer = Join-Path $outRoot $setupName
        Remove-Item -LiteralPath $installer -Force -ErrorAction SilentlyContinue

        & $iscc /Qp "/DArchitecture=$architecture" "/DVersion=$version" "/DExePath=$exe" "/O$outRoot" $definition
        if ($LASTEXITCODE -ne 0) { throw "Luqri installer build failed for $architecture ($LASTEXITCODE)." }

        [void]$keptFiles.Add(([IO.Path]::GetFullPath($installer)))
        $setupHash = (Get-FileHash -LiteralPath $installer -Algorithm SHA256).Hash.ToLowerInvariant()
        $setupSize = (Get-Item -LiteralPath $installer).Length
        Write-Output $installer

        $archEntry['setup'] = [ordered]@{
            url    = "$cleanRepoUrl/releases/download/$effectiveTag/$setupName"
            sha256 = $setupHash
            size   = [int64]$setupSize
        }
    }

    $windowsArchMap[$architecture] = $archEntry
}

if ($Manifest -and $detectedVersion -and $windowsArchMap.Count -gt 0) {
    $effectiveTag = if ($Tag) { $Tag } else { "v$detectedVersion" }
    $manifestObj = [ordered]@{
        schemaVersion       = 1
        version             = $detectedVersion
        tag                 = $effectiveTag
        publishedAt         = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')
        releaseUrl          = "$cleanRepoUrl/releases/tag/$effectiveTag"
        notes               = $Notes
        minSupportedVersion = $MinSupportedVersion
        windows             = $windowsArchMap
    }

    $manifestJson = ($manifestObj | ConvertTo-Json -Depth 6) + "`n"
    $latestJsonPath = Join-Path $outRoot 'latest.json'
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [IO.File]::WriteAllText($latestJsonPath, $manifestJson, $utf8NoBom)
    [void]$keptFiles.Add(([IO.Path]::GetFullPath($latestJsonPath)))
    Write-Output $latestJsonPath
}

if (-not $KeepIntermediates) {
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
