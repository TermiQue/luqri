param(
    [ValidateSet('win-x64', 'win-arm64')]
    [string[]]$Runtime,
    [string]$Compiler = 'ISCC.exe',
    [switch]$Checksum
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$definition = Join-Path $root 'Luqri.iss'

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
        throw "Inno Setup compiler '$Compiler' was not found in PATH or standard install locations."
    }
}

$buildScript = Join-Path $PSScriptRoot 'build-windows.ps1'

$exes = if ($PSBoundParameters.ContainsKey('Runtime')) {
    & $buildScript -Runtime $Runtime
} else {
    & $buildScript
}

foreach ($exe in @($exes)) {
    if (-not $exe -or -not (Test-Path -LiteralPath $exe)) { continue }
    $payload = Split-Path -Parent $exe
    $folderName = Split-Path -Leaf $payload
    $rid = $folderName.Substring('Luqri-'.Length)
    $architecture = $rid.Substring(4)
    $fileVersion = [Diagnostics.FileVersionInfo]::GetVersionInfo($exe)
    $version = '{0}.{1}.{2}' -f $fileVersion.FileMajorPart, $fileVersion.FileMinorPart, $fileVersion.FileBuildPart

    $installer = Join-Path $payload "Luqri-Setup-$architecture.exe"
    $shaFile = "$installer.sha256"
    Remove-Item -LiteralPath $installer, $shaFile -Force -ErrorAction SilentlyContinue

    & $iscc /Qp "/DArchitecture=$architecture" "/DVersion=$version" "/DPublishDir=$payload" "/O$payload" $definition
    if ($LASTEXITCODE -ne 0) { throw "Luqri installer build failed for $rid ($LASTEXITCODE)." }

    Write-Output $installer
    if ($Checksum) {
        $hash = (Get-FileHash -LiteralPath $installer -Algorithm SHA256).Hash.ToLowerInvariant()
        [IO.File]::WriteAllText($shaFile, "$hash  $(Split-Path -Leaf $installer)`n")
        Write-Output $shaFile
    }
}
