param(
    [ValidateSet('win-x64', 'win-arm64')]
    [string[]]$Runtime,
    [string]$Compiler = 'ISCC.exe',
    [switch]$PortableOnly,
    [string]$RepoUrl = 'https://github.com/TermiQue/luqri',
    [string]$Tag = '',
    [string]$Notes = '',
    [string]$MinSupportedVersion = '1.0.0',
    [switch]$Checksum
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$root = Split-Path -Parent $PSScriptRoot
$definition = Join-Path $root 'Luqri.iss'
$releaseDir = Join-Path $root '.build\release'
New-Item -ItemType Directory -Path $releaseDir -Force | Out-Null

$iscc = $null
if (-not $PortableOnly) {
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
            throw "Inno Setup compiler '$Compiler' was not found in PATH or standard install locations (pass -PortableOnly to build portable packages only)."
        }
    }
}

$buildScript = Join-Path $PSScriptRoot 'build-windows.ps1'
$exes = if ($PSBoundParameters.ContainsKey('Runtime')) {
    & $buildScript -Runtime $Runtime
} else {
    & $buildScript
}

$cleanRepoUrl = $RepoUrl.TrimEnd('/')
$detectedVersion = $null
$windowsArchMap = [ordered]@{}

function New-PortableZip {
    param(
        [string]$ExePath,
        [string]$LicensePath,
        [string]$DestinationZip
    )
    if (Test-Path -LiteralPath $DestinationZip) {
        Remove-Item -LiteralPath $DestinationZip -Force
    }
    $zip = [System.IO.Compression.ZipFile]::Open($DestinationZip, [System.IO.Compression.ZipArchiveMode]::Create)
    try {
        [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
            $zip, $ExePath, 'Luqri.exe', [System.IO.Compression.CompressionLevel]::Optimal)
        if (Test-Path -LiteralPath $LicensePath) {
            [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $zip, $LicensePath, 'Lucide-LICENSE.txt', [System.IO.Compression.CompressionLevel]::Optimal)
        }
    } finally {
        $zip.Dispose()
    }
}

foreach ($exe in @($exes)) {
    if (-not $exe -or -not (Test-Path -LiteralPath $exe)) { continue }
    $payload = Split-Path -Parent $exe
    $folderName = Split-Path -Leaf $payload
    $rid = $folderName.Substring('Luqri-'.Length)
    $architecture = $rid.Substring(4)
    $fileVersion = [Diagnostics.FileVersionInfo]::GetVersionInfo($exe)
    $version = '{0}.{1}.{2}' -f $fileVersion.FileMajorPart, $fileVersion.FileMinorPart, $fileVersion.FileBuildPart
    if (-not $detectedVersion) { $detectedVersion = $version }

    $effectiveTag = if ($Tag) { $Tag } else { "v$version" }
    $licenseFile = Join-Path $payload 'Lucide-LICENSE.txt'

    # 1. Portable ZIP package (Everything-style zero-registry portable archive)
    $portableName = "Luqri-Portable-$architecture.zip"
    $portableZip = Join-Path $releaseDir $portableName
    $portableShaFile = "$portableZip.sha256"
    Remove-Item -LiteralPath $portableZip, $portableShaFile -Force -ErrorAction SilentlyContinue

    New-PortableZip -ExePath $exe -LicensePath $licenseFile -DestinationZip $portableZip
    $portableHash = (Get-FileHash -LiteralPath $portableZip -Algorithm SHA256).Hash.ToLowerInvariant()
    $portableSize = (Get-Item -LiteralPath $portableZip).Length
    Copy-Item -LiteralPath $portableZip -Destination (Join-Path $payload $portableName) -Force
    Write-Output $portableZip

    if ($Checksum) {
        [IO.File]::WriteAllText($portableShaFile, "$portableHash  $portableName`n")
        Write-Output $portableShaFile
    }

    $archEntry = [ordered]@{
        portable = [ordered]@{
            url    = "$cleanRepoUrl/releases/download/$effectiveTag/$portableName"
            sha256 = $portableHash
            size   = [int64]$portableSize
        }
    }

    # 2. Setup Installer package (Inno Setup)
    if (-not $PortableOnly -and $iscc) {
        $setupName = "Luqri-Setup-$architecture.exe"
        $installer = Join-Path $payload $setupName
        $releaseInstaller = Join-Path $releaseDir $setupName
        $setupShaFile = "$releaseInstaller.sha256"
        Remove-Item -LiteralPath $installer, $releaseInstaller, $setupShaFile -Force -ErrorAction SilentlyContinue

        & $iscc /Qp "/DArchitecture=$architecture" "/DVersion=$version" "/DPublishDir=$payload" "/O$payload" $definition
        if ($LASTEXITCODE -ne 0) { throw "Luqri installer build failed for $rid ($LASTEXITCODE)." }

        Copy-Item -LiteralPath $installer -Destination $releaseInstaller -Force
        $setupHash = (Get-FileHash -LiteralPath $releaseInstaller -Algorithm SHA256).Hash.ToLowerInvariant()
        $setupSize = (Get-Item -LiteralPath $releaseInstaller).Length
        Write-Output $releaseInstaller

        if ($Checksum) {
            [IO.File]::WriteAllText($setupShaFile, "$setupHash  $setupName`n")
            Copy-Item -LiteralPath $setupShaFile -Destination "$installer.sha256" -Force
            Write-Output $setupShaFile
        }

        $archEntry['setup'] = [ordered]@{
            url    = "$cleanRepoUrl/releases/download/$effectiveTag/$setupName"
            sha256 = $setupHash
            size   = [int64]$setupSize
        }
    }

    # 3. Standalone Legacy Cleanup & Migration Tool (kept separate from Luqri packages & latest.json)
    $migrateSource = Join-Path $root ".build\Luqri-Migrate-$rid\Luqri-Migrate.exe"
    if (Test-Path -LiteralPath $migrateSource) {
        $migrateName = "Luqri-Migrate-$architecture.exe"
        $releaseMigrate = Join-Path $releaseDir $migrateName
        $migrateShaFile = "$releaseMigrate.sha256"
        Remove-Item -LiteralPath $releaseMigrate, $migrateShaFile -Force -ErrorAction SilentlyContinue
        Copy-Item -LiteralPath $migrateSource -Destination $releaseMigrate -Force
        Write-Output $releaseMigrate

        if ($Checksum) {
            $migrateHash = (Get-FileHash -LiteralPath $releaseMigrate -Algorithm SHA256).Hash.ToLowerInvariant()
            [IO.File]::WriteAllText($migrateShaFile, "$migrateHash  $migrateName`n")
            Write-Output $migrateShaFile
        }
    }

    $windowsArchMap[$architecture] = $archEntry
}

if ($detectedVersion -and $windowsArchMap.Count -gt 0) {
    $effectiveTag = if ($Tag) { $Tag } else { "v$detectedVersion" }
    $manifest = [ordered]@{
        schemaVersion       = 1
        version             = $detectedVersion
        tag                 = $effectiveTag
        publishedAt         = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')
        releaseUrl          = "$cleanRepoUrl/releases/tag/$effectiveTag"
        notes               = $Notes
        minSupportedVersion = $MinSupportedVersion
        windows             = $windowsArchMap
    }

    $manifestJson = ($manifest | ConvertTo-Json -Depth 6) + "`n"
    $latestJsonPath = Join-Path $releaseDir 'latest.json'
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [IO.File]::WriteAllText($latestJsonPath, $manifestJson, $utf8NoBom)
    Write-Output $latestJsonPath
}
