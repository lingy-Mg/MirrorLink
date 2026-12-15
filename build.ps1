#requires -Version 7.2
[CmdletBinding()]
param(
    [string]$BuildRoot = (Join-Path $PSScriptRoot 'artifacts\build'),
    [string]$Destination,
    [string]$ArchiveDirectory = (Join-Path $PSScriptRoot 'artifacts\archives'),
    [string]$DeployDirectory,
    [switch]$ReplacePackage,
    [switch]$Rebuild
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'scripts\Release.Common.ps1')
if (!$DeployDirectory) { $DeployDirectory = Get-DeploymentDirectory }
$version = Get-ReleaseVersion
$BuildRoot = Resolve-FullPath $BuildRoot
if (!$Destination) { $Destination = Join-Path $PSScriptRoot "artifacts\packages\MirrorLink-$version-win64" }
$Destination, $ArchiveDirectory, $DeployDirectory = (Resolve-FullPath $Destination), (Resolve-FullPath $ArchiveDirectory), (Resolve-FullPath $DeployDirectory)
foreach ($path in $BuildRoot, $Destination, $ArchiveDirectory) { Assert-OutputPath $path }
Assert-SeparatePaths @($BuildRoot, $Destination, $ArchiveDirectory, $DeployDirectory)
$logs = Join-Path $PSScriptRoot ('artifacts\logs\' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff') + '-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
Assert-NoLinks (Join-Path $PSScriptRoot 'artifacts')
New-Item -ItemType Directory -Path $BuildRoot, $logs -Force | Out-Null
$lock = $null
try {
    $lock = [IO.File]::Open((Join-Path $PSScriptRoot 'artifacts\.build.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
    & python (Join-Path $PSScriptRoot 'scripts\check-repository.py')
    if ($LASTEXITCODE) { throw 'Repository hygiene check failed.' }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (!(Test-Path -LiteralPath $vswhere)) { throw 'Install Visual Studio C++ desktop / WinUI components and Windows SDK 10.0.26100.' }
    $msbuild = & $vswhere -latest -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
    if (!$msbuild) { throw 'MSBuild was not found.' }
    function Invoke-BuildStep([string]$Name, [string]$Command, [string[]]$Arguments) {
        & $Command @Arguments 2>&1 | Tee-Object -FilePath (Join-Path $logs "$Name.log") | Out-Host
        if ($LASTEXITCODE) { throw "$Name failed ($LASTEXITCODE). Logs: $logs" }
    }
    $target = if ($Rebuild) { '/t:Rebuild' } else { '/t:Build' }
    $common = @('/m', '/v:minimal', '/nologo', '/p:Configuration=Release', '/p:Platform=x64', "/p:BuildRoot=$BuildRoot\")
    Invoke-BuildStep 'application' $msbuild (@((Join-Path $PSScriptRoot 'src\MirrorLink.vcxproj'), $target, '/restore') + $common)
    Invoke-BuildStep 'apk-shell' $msbuild (@((Join-Path $PSScriptRoot 'src\ApkShell.vcxproj'), $target) + $common)
    & (Join-Path $PSScriptRoot 'scripts\package.ps1') -BuildRoot $BuildRoot -Destination $Destination -ArchiveDirectory $ArchiveDirectory -DeployDirectory $DeployDirectory -ReplacePackage:$ReplacePackage
    Write-Host "Build, package and deployment completed: $version. Logs: $logs"
} finally {
    if ($lock) { $lock.Dispose() }
}
