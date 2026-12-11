param(
    [ValidateSet('win-x64', 'win-arm64')]
    [string[]]$Runtime,
    [string]$Compiler = 'ISCC.exe',
    [switch]$Checksum
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$definition = Join-Path $root 'Luqri.iss'
$iscc = (Get-Command -Name $Compiler -CommandType Application).Source
$buildScript = Join-Path $PSScriptRoot 'build-windows.ps1'

$exes = if ($PSBoundParameters.ContainsKey('Runtime')) {
    & $buildScript -Runtime $Runtime
} else {
    & $buildScript
}

foreach ($exe in @($exes)) {
    if (-not $exe -or -not (Test-Path $exe)) { continue }
    $payload = Split-Path -Parent $exe
    $folderName = Split-Path -Leaf $payload
    $rid = $folderName.Substring('Luqri-'.Length)
    $architecture = $rid.Substring(4)
    $fileVersion = [Diagnostics.FileVersionInfo]::GetVersionInfo($exe)
    $version = '{0}.{1}.{2}' -f $fileVersion.FileMajorPart, $fileVersion.FileMinorPart, $fileVersion.FileBuildPart

    & $iscc /Qp "/DArchitecture=$architecture" "/DVersion=$version" "/DPublishDir=$payload" "/O$payload" $definition
    if ($LASTEXITCODE -ne 0) { throw "Luqri installer build failed for $rid ($LASTEXITCODE)." }

    $installer = Join-Path $payload "Luqri-Setup-$architecture.exe"
    Write-Output $installer
    if ($Checksum) {
        $hash = (Get-FileHash -LiteralPath $installer -Algorithm SHA256).Hash.ToLowerInvariant()
        $shaFile = "$installer.sha256"
        [IO.File]::WriteAllText($shaFile, "$hash  $(Split-Path -Leaf $installer)`n")
        Write-Output $shaFile
    }
}
