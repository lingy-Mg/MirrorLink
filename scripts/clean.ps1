#requires -Version 7.2
[CmdletBinding(SupportsShouldProcess)]
param(
    [string]$ArtifactRoot = (Join-Path $PSScriptRoot '..\artifacts'),
    [ValidateSet('Build', 'Cache', 'Logs', 'Tests', 'Staging', 'History', 'Legacy')][string[]]$Scope = @('Build', 'Logs', 'Tests', 'Staging'),
    [ValidateRange(0, 3650)][int]$OlderThanDays = 14,
    [switch]$Apply
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Release.Common.ps1')
$artifacts = Resolve-FullPath $ArtifactRoot
Assert-OutputPath $artifacts
if (!(Test-PathWithin $artifacts (Join-Path $script:ProjectRoot 'artifacts'))) { throw 'Cleanup root must be within project artifacts.' }
if (!(Test-Path -LiteralPath $artifacts)) { return }
Assert-NoLinks $artifacts
$locks = @()
try {
    foreach ($name in '.build.lock', '.package.lock') { $locks += [IO.File]::Open((Join-Path $artifacts $name), 'OpenOrCreate', 'ReadWrite', 'None') }
    $cutoff = (Get-Date).AddDays(-$OlderThanDays)
    foreach ($kind in $Scope) {
        $parent = Join-Path $artifacts $kind.ToLowerInvariant()
        if (!(Test-Path -LiteralPath $parent)) { continue }
        # Select complete work directories, never individual files inside a build.
        $candidates = if ($kind -in 'Build', 'Cache', 'Tests') { @(Get-Item -LiteralPath $parent) } else { @(Get-ChildItem -LiteralPath $parent -Force) }
        foreach ($item in $candidates) {
            $newest = $item.LastWriteTime
            if ($item.PSIsContainer) {
                $recent = Get-ChildItem -LiteralPath $item.FullName -Recurse -File -Force | Sort-Object LastWriteTime -Descending | Select-Object -First 1
                if ($recent -and $recent.LastWriteTime -gt $newest) { $newest = $recent.LastWriteTime }
            }
            if ($newest -gt $cutoff) { continue }
            $path = Resolve-FullPath $item.FullName
            Assert-OutputPath $path
            if (!(Test-PathWithin $path $artifacts) -or $path -eq $artifacts) { throw "Unsafe cleanup target: $path" }
            Write-Host "Cleanup candidate: $path"
            if ($Apply -and $PSCmdlet.ShouldProcess($path, 'Remove generated artifacts')) { Remove-Item -LiteralPath $path -Force -Recurse }
        }
    }
    if (!$Apply) { Write-Host 'Preview only. Use -Apply to remove the listed paths. Packages and archives are never selected.' }
} finally { foreach ($handle in $locks) { $handle.Dispose() } }
