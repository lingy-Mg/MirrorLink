param(
    [Parameter(Mandatory = $true)][string]$Source,
    [string]$Destination,
    [switch]$SkipAssociationUpdate,
    [switch]$AllowLegacyPackage
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'scripts\Release.Common.ps1')
$fixedDirectory = Get-DeploymentDirectory
if (!$Destination) { $Destination = $fixedDirectory }
$sourceRoot = (Get-Item -LiteralPath $Source).FullName.TrimEnd('\')
$deployRoot = [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)).TrimEnd('\')
Assert-NoLinks $sourceRoot
$manifestVerified = $false
if (Test-Path -LiteralPath (Join-Path $sourceRoot 'release.json')) {
    $packageVersion = (Get-Content -LiteralPath (Join-Path $sourceRoot 'release.json') -Raw | ConvertFrom-Json).version
    $null = Test-ReleasePackage $sourceRoot $packageVersion
    $manifestVerified = $true
} elseif (!$AllowLegacyPackage) {
    throw 'Package has no release.json. Use the new packaging pipeline, or explicitly pass -AllowLegacyPackage for a reviewed old package.'
}
if ($sourceRoot -eq $deployRoot -or $deployRoot.StartsWith($sourceRoot + '\', [StringComparison]::OrdinalIgnoreCase) -or
    $sourceRoot.StartsWith($deployRoot + '\', [StringComparison]::OrdinalIgnoreCase) -or
    $deployRoot -eq [IO.Path]::GetPathRoot($deployRoot).TrimEnd('\')) {
    throw 'Source and destination must be separate non-root directories.'
}
foreach ($required in 'MirrorLink.exe', 'MirrorLink.ApkIcons.dll', 'MirrorLink.pri', 'tools\adb.exe') {
    if (!(Test-Path -LiteralPath (Join-Path $sourceRoot $required) -PathType Leaf)) { throw "Incomplete package: $required" }
}
Assert-NoLinks $deployRoot -AncestorsOnly
Assert-NoLinks ($deployRoot + '.backups') -AncestorsOnly
Assert-NoLinks (Join-Path $deployRoot '.mirrorlink-deployment.json') -AncestorsOnly
Assert-NoLinks (Join-Path $deployRoot '.mirrorlink-deploy.lock') -AncestorsOnly
New-Item -ItemType Directory -Path $deployRoot -Force | Out-Null
$deploymentLock = [IO.File]::Open((Join-Path $deployRoot '.mirrorlink-deploy.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
try {
if ((Get-Item -LiteralPath $deployRoot).Attributes -band [IO.FileAttributes]::ReparsePoint) {
    throw 'Deployment through a directory link is not supported.'
}
$version = (Get-Item -LiteralPath (Join-Path $sourceRoot 'MirrorLink.exe')).VersionInfo.FileVersion
$files = @(Get-ChildItem -LiteralPath $sourceRoot -Recurse -File | Sort-Object FullName | ForEach-Object {
    $relative = $_.FullName.Substring($sourceRoot.Length + 1)
    $target = Join-Path $deployRoot $relative
    $parent = [IO.Path]::GetDirectoryName($target)
    while ($parent.Length -gt $deployRoot.Length) {
        if ((Test-Path -LiteralPath $parent) -and ((Get-Item -LiteralPath $parent).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Deployment path contains a directory link: $parent"
        }
        $parent = [IO.Path]::GetDirectoryName($parent)
    }
    if ((Test-Path -LiteralPath $target) -and ((Get-Item -LiteralPath $target).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Deployment target is a link: $target"
    }
    $hash = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash
    $exists = Test-Path -LiteralPath $target -PathType Leaf
    [pscustomobject]@{
        Source = $_.FullName; Target = $target; Relative = $relative; Hash = $hash; Existed = $exists
        Changed = !$exists -or (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash -ne $hash
    }
})
$changed = @($files | Where-Object Changed)
$stoppedAdb = @()

function Test-TargetWritable([string]$Path) {
    $handle = $null
    try {
        $handle = [IO.File]::Open($Path, [IO.FileMode]::Open, [IO.FileAccess]::Write, [IO.FileShare]::Read)
    } finally {
        if ($handle) { $handle.Dispose() }
    }
}
function Stop-DeploymentAdb([string]$LockedFile) {
    if ([IO.Path]::GetFileName($LockedFile) -notin 'adb.exe', 'AdbWinApi.dll', 'AdbWinUsbApi.dll') { return @() }
    $stopped = @()
    $candidates = @(Get-CimInstance Win32_Process -Filter "Name='adb.exe'" | Where-Object {
        $_.ExecutablePath -and $_.ExecutablePath.StartsWith($deployRoot + '\', [StringComparison]::OrdinalIgnoreCase)
    })
    foreach ($candidate in $candidates) {
        $process = Get-Process -Id $candidate.ProcessId -ErrorAction SilentlyContinue
        if (!$process) { continue }
        # Recheck the live process path before stopping, guarding against PID reuse.
        if (!$process.Path -or ![string]::Equals($process.Path, $candidate.ExecutablePath, [StringComparison]::OrdinalIgnoreCase)) { continue }
        Write-Host "Stopping locked deployment ADB: $($process.Id) $($process.Path)"
        $stopped += $process.Id
        Stop-Process -InputObject $process -Force
        if (!$process.WaitForExit(5000)) { throw "ADB did not stop: $($process.Id)" }
    }
    return $stopped
}
function Test-FileLock([System.Exception]$Failure) {
    return (($Failure.GetBaseException().HResult -band 0xffff) -in 32, 33)
}
# Probe every changed existing file before replacing any file. Only an ADB lock
# authorizes process termination; other locks fail without stopping unrelated apps.
foreach ($file in $changed) {
    if (!$file.Existed) { continue }
    try { Test-TargetWritable $file.Target }
    catch {
        if (!(Test-FileLock $_.Exception)) { throw "Deployment file is not writable: $($file.Target). $($_.Exception.Message)" }
        $killed = @(Stop-DeploymentAdb $file.Target)
        $stoppedAdb += $killed
        if (!$killed.Count) { throw "Deployment file is locked or not writable: $($file.Target). $($_.Exception.Message)" }
        Test-TargetWritable $file.Target
    }
}
$backup = $null
if (@($changed | Where-Object Existed).Count) {
    $backupRoot = $deployRoot + '.backups'
    $backup = Join-Path $backupRoot ((Get-Date -Format 'yyyyMMdd-HHmmss-fff') + '-' + $version + '-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
    foreach ($file in $changed | Where-Object Existed) {
        $saved = Join-Path $backup $file.Relative
        New-Item -ItemType Directory -Path ([IO.Path]::GetDirectoryName($saved)) -Force | Out-Null
        Copy-Item -LiteralPath $file.Target -Destination $saved -Force
        if ((Get-FileHash -LiteralPath $saved).Hash -ne (Get-FileHash -LiteralPath $file.Target).Hash) { throw "Backup SHA256 mismatch: $($file.Relative)" }
    }
}
try {
    foreach ($file in $changed) {
        New-Item -ItemType Directory -Path ([IO.Path]::GetDirectoryName($file.Target)) -Force | Out-Null
        try { Copy-Item -LiteralPath $file.Source -Destination $file.Target -Force }
        catch {
            if (!(Test-FileLock $_.Exception)) { throw }
            $killed = @(Stop-DeploymentAdb $file.Target)
            $stoppedAdb += $killed
            if (!$killed.Count) { throw }
            Copy-Item -LiteralPath $file.Source -Destination $file.Target -Force
        }
    }
    foreach ($file in $files) {
        if ((Get-FileHash -LiteralPath $file.Target -Algorithm SHA256).Hash -ne $file.Hash) {
            throw "Deployment SHA256 mismatch: $($file.Relative)"
        }
    }
} catch {
    throw "Deployment failed. Previous changed files are backed up at: $backup. $($_.Exception.Message)"
}
# Keep an existing MirrorLink association on the fixed installation directory.
# Do not recreate a removed association or touch Windows' protected UserChoice.
$commandKey = Get-Item -LiteralPath 'HKCU:\Software\Classes\MirrorLink.Apk\shell\open\command' -ErrorAction SilentlyContinue
if ($commandKey -and !$SkipAssociationUpdate -and !(Test-PathWithin $deployRoot $script:ProjectRoot) -and
    [string]::Equals($deployRoot, $fixedDirectory, [StringComparison]::OrdinalIgnoreCase)) {
    function Set-RegistryDefault([string]$Path, [string]$Value) {
        $key = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($Path, $true)
        if (!$key) { return }
        try { $key.SetValue('', $Value, [Microsoft.Win32.RegistryValueKind]::String) }
        finally { $key.Dispose() }
    }
    Set-RegistryDefault 'Software\Classes\MirrorLink.Apk\shell\open\command' ('"' + (Join-Path $deployRoot 'MirrorLink.exe') + '" --install-apk "%1"')
    $iconKey = Get-Item -LiteralPath 'HKCU:\Software\Classes\MirrorLink.Apk\DefaultIcon' -ErrorAction SilentlyContinue
    if ($iconKey) { Set-RegistryDefault 'Software\Classes\MirrorLink.Apk\DefaultIcon' ('"' + (Join-Path $deployRoot 'MirrorLink.exe') + '",0') }
    $handlerKey = Get-Item -LiteralPath 'HKCU:\Software\Classes\MirrorLink.Apk\shellex\IconHandler' -ErrorAction SilentlyContinue
    if ($handlerKey) {
        $inproc = Get-Item -LiteralPath ('HKCU:\Software\Classes\CLSID\' + $handlerKey.GetValue('') + '\InprocServer32') -ErrorAction SilentlyContinue
        if ($inproc) { Set-RegistryDefault ('Software\Classes\CLSID\' + $handlerKey.GetValue('') + '\InprocServer32') (Join-Path $deployRoot 'MirrorLink.ApkIcons.dll') }
    }
    if (!('MirrorLink.DeploymentShell' -as [type])) {
        Add-Type -TypeDefinition 'namespace MirrorLink { public static class DeploymentShell { [System.Runtime.InteropServices.DllImport("shell32.dll")] public static extern void SHChangeNotify(uint eventId, uint flags, System.IntPtr first, System.IntPtr second); } }'
    }
    [MirrorLink.DeploymentShell]::SHChangeNotify(0x08000000, 0, [IntPtr]::Zero, [IntPtr]::Zero)
}
$report = [ordered]@{
    version = $version; deployedAt = [DateTimeOffset]::Now.ToString('o'); destination = $deployRoot
    packageManifestVerified = $manifestVerified
    verifiedFiles = $files.Count; updatedFiles = $changed.Count; backup = $backup; stoppedAdb = @($stoppedAdb)
}
$report | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $deployRoot '.mirrorlink-deployment.json') -Encoding utf8
Write-Host "Deployed MirrorLink $version to $deployRoot; $($files.Count) SHA256 hashes verified; $($changed.Count) files updated."
if ($backup) { Write-Host "Previous changed files: $backup" }
} finally { $deploymentLock.Dispose() }
