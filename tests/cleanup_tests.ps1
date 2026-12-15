param()
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\scripts\Release.Common.ps1')
$qaParent = Join-Path $script:ProjectRoot 'artifacts\tests'
$qa = Join-Path $qaParent ('cleanup-' + [guid]::NewGuid().ToString('N'))
$clean = Join-Path $script:ProjectRoot 'scripts\clean.ps1'
$lock = $null
function Assert([bool]$Condition, [string]$Message) { if (!$Condition) { throw $Message } }
try {
    foreach ($folder in 'logs\old', 'logs\recent', 'packages\keep', 'archives', 'history\keep', 'legacy\keep', 'build') {
        $directory = Join-Path $qa $folder
        New-Item -ItemType Directory -Path $directory -Force | Out-Null
        Set-Content -LiteralPath (Join-Path $directory 'sentinel.txt') 'owned regression fixture'
    }
    $old = Join-Path $qa 'logs\old'
    (Get-Item -LiteralPath (Join-Path $old 'sentinel.txt')).LastWriteTime = (Get-Date).AddDays(-30)
    (Get-Item -LiteralPath $old).LastWriteTime = (Get-Date).AddDays(-30)
    & $clean -ArtifactRoot $qa
    Assert (Test-Path -LiteralPath $old) 'Preview removed files.'
    & $clean -ArtifactRoot $qa -Apply -WhatIf
    Assert (Test-Path -LiteralPath $old) 'WhatIf removed files.'
    Write-Host 'PASS preview and WhatIf preserve files'
    & $clean -ArtifactRoot $qa -Apply
    Assert (!(Test-Path -LiteralPath $old)) 'Old log was not removed.'
    Assert (Test-Path -LiteralPath (Join-Path $qa 'logs\recent\sentinel.txt')) 'Recent log was removed.'
    foreach ($folder in 'packages\keep', 'archives', 'history\keep', 'legacy\keep', 'build') {
        Assert (Test-Path -LiteralPath (Join-Path $qa "$folder\sentinel.txt")) "Protected/recent artifact was removed: $folder"
    }
    Write-Host 'PASS cleanup removes only old selected output and preserves releases and archives'
    $lock = [IO.File]::Open((Join-Path $qa '.build.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
    $failed = $false
    try { & $clean -ArtifactRoot $qa -Scope Build -OlderThanDays 0 -Apply } catch { $failed = $true }
    Assert $failed 'Cleanup ignored an active build lock.'
    Assert (Test-Path -LiteralPath (Join-Path $qa 'build\sentinel.txt')) 'Cleanup changed a locked build.'
    $lock.Dispose(); $lock = $null
    Write-Host 'PASS active build prevents cleanup before any removal'
    $failed = $false
    try { & $clean -ArtifactRoot (Join-Path $script:ProjectRoot 'src') -Apply } catch { $failed = $true }
    Assert $failed 'Cleanup accepted a source directory.'
    Write-Host 'PASS cleanup rejects a source directory'
    Write-Host 'ALL 4 CLEANUP SCENARIOS PASSED'
} finally {
    if ($lock) { $lock.Dispose() }
    if (Test-Path -LiteralPath $qa) { Remove-OwnedDirectory $qa $qaParent }
}
