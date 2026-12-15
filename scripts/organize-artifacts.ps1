#requires -Version 7.2
[CmdletBinding(SupportsShouldProcess)]
param([switch]$Apply)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Release.Common.ps1')
$artifacts = Join-Path $script:ProjectRoot 'artifacts'
Assert-NoLinks $artifacts
$items = @(Get-ChildItem -LiteralPath $script:ProjectRoot -Force | Where-Object {
    ($_.PSIsContainer -and ($_.Name -in 'build', 'dist', '发布版', '.work' -or $_.Name -like 'dist-*')) -or
    (!$_.PSIsContainer -and ($_.Name -like 'MirrorLink-*.zip' -or $_.Name -like '*-results.txt'))
})
if (!$items.Count) { Write-Host 'No legacy artifacts found.'; return }
$target = Join-Path $artifacts ('legacy\' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff') + '-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
Assert-OutputPath $target
foreach ($item in $items) {
    $source = Resolve-FullPath $item.FullName
    if ([IO.Path]::GetDirectoryName($source) -ne $script:ProjectRoot) { throw 'Legacy source is outside the project root.' }
    Assert-NoLinks $source
    if (Test-Path -LiteralPath (Join-Path $script:ProjectRoot '.git')) {
        $tracked = @(& git -C $script:ProjectRoot ls-files -- $item.Name)
        if ($LASTEXITCODE) { throw 'Cannot check Git tracking.' }
        if ($tracked.Count) { throw "Legacy output is tracked; review and untrack it first: $($item.Name)" }
    }
    Write-Host "$($item.Name) -> $target"
}
if (!$Apply) { Write-Host 'Preview only. Use -Apply to move and hash-verify these artifacts.'; return }
New-Item -ItemType Directory -Path $target -Force | Out-Null
$manifest = @()
foreach ($item in $items) {
    $saved = Join-Path $target $item.Name
    if (!$PSCmdlet.ShouldProcess($item.FullName, "Archive to $saved")) { continue }
    if ($item.PSIsContainer) { $before = @(Get-TreeHashes $item.FullName) }
    else { $before = @([pscustomobject]@{ path = $item.Name; sha256 = (Get-FileHash -LiteralPath $item.FullName).Hash.ToLowerInvariant() }) }
    # Every source and destination was checked before the first move.
    Move-Item -LiteralPath $item.FullName -Destination $saved
    if ($item.PSIsContainer) { $after = @(Get-TreeHashes $saved) }
    else { $after = @([pscustomobject]@{ path = $item.Name; sha256 = (Get-FileHash -LiteralPath $saved).Hash.ToLowerInvariant() }) }
    if (Compare-Object @($before | ConvertTo-Json -Compress) @($after | ConvertTo-Json -Compress)) { throw "Migration SHA256 mismatch: $saved" }
    $manifest += [pscustomobject]@{ original = $item.Name; files = $after }
    $manifest | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $target 'migration.json') -Encoding utf8
}
Write-Host "Legacy artifacts preserved and hash-verified: $target"
