param(
    [Parameter(Mandatory = $true)][string]$Package,
    [Parameter(Mandatory = $true)][string]$CoreTests
)
$ErrorActionPreference = 'Stop'
$qaBase = Join-Path $env:LOCALAPPDATA 'MirrorLinkDeployQA'
$qaRoot = Join-Path $qaBase ([guid]::NewGuid().ToString('N'))
$source = Join-Path $qaRoot 'source'
$target = Join-Path $qaRoot 'target'
$outside = Join-Path $qaRoot 'outside'
$deploy = Join-Path $PSScriptRoot '..\deploy.ps1'
$processes = @()
$associationBefore = Get-Item -LiteralPath 'HKCU:\Software\Classes\MirrorLink.Apk\shell\open\command' -ErrorAction SilentlyContinue
$associationCommand = if ($associationBefore) { $associationBefore.GetValue('') } else { $null }
function Assert([bool]$Condition, [string]$Message) { if (!$Condition) { throw $Message } }
try {
    New-Item -ItemType Directory -Path (Join-Path $source 'tools'), (Join-Path $target 'tools'), $outside -Force | Out-Null
    Get-ChildItem -LiteralPath $Package -Force | Copy-Item -Destination $source -Recurse -Force
    Set-Content -LiteralPath (Join-Path $target 'keep-user-file.txt') -Value 'preserve this file'
    Copy-Item -LiteralPath $CoreTests -Destination (Join-Path $target 'tools\adb.exe')
    Copy-Item -LiteralPath $CoreTests -Destination (Join-Path $outside 'adb.exe')
    $locked = Start-Process -FilePath (Join-Path $target 'tools\adb.exe') -ArgumentList '--sleep' -WindowStyle Hidden -PassThru
    $foreign = Start-Process -FilePath (Join-Path $outside 'adb.exe') -ArgumentList '--sleep' -WindowStyle Hidden -PassThru
    $processes += $locked, $foreign
    & $deploy -Source $source -Destination $target
    $associationAfter = Get-Item -LiteralPath 'HKCU:\Software\Classes\MirrorLink.Apk\shell\open\command' -ErrorAction SilentlyContinue
    Assert ((!$associationAfter -and !$associationBefore) -or ($associationAfter -and $associationAfter.GetValue('') -eq $associationCommand)) 'An isolated deployment changed the APK association.'
    $report = Get-Content -LiteralPath (Join-Path $target '.mirrorlink-deployment.json') -Raw -Encoding utf8 | ConvertFrom-Json
    Assert ($report.stoppedAdb -contains $locked.Id) 'The locked target ADB was not stopped.'
    Assert (Test-Path -LiteralPath (Join-Path $target 'keep-user-file.txt')) 'An unrelated destination file was removed.'
    Assert (Test-Path -LiteralPath (Join-Path $report.backup 'tools\adb.exe')) 'The replaced ADB was not backed up.'
    Assert ($foreign.WaitForExit(5000) -and $foreign.ExitCode -eq 0) 'An ADB process outside the destination was stopped.'
    Write-Output 'PASS locked target ADB stops, foreign ADB survives, backup and unrelated files preserved'

    & $deploy -Source $source -Destination $target -SkipAssociationUpdate
    $report = Get-Content -LiteralPath (Join-Path $target '.mirrorlink-deployment.json') -Raw -Encoding utf8 | ConvertFrom-Json
    Assert ($report.updatedFiles -eq 0 -and @($report.stoppedAdb).Count -eq 0) 'An unchanged package caused writes or process termination.'
    Write-Output 'PASS identical package skips writes and does not stop ADB'

    Copy-Item -LiteralPath $CoreTests -Destination (Join-Path $target 'MirrorLink.exe') -Force
    $app = Start-Process -FilePath (Join-Path $target 'MirrorLink.exe') -ArgumentList '--sleep' -WindowStyle Hidden -PassThru
    $processes += $app
    $failed = $false
    try { & $deploy -Source $source -Destination $target -SkipAssociationUpdate }
    catch { $failed = $_.Exception.Message -like '*locked or not writable*MirrorLink.exe*' }
    Assert $failed 'A non-ADB executable lock should fail without stopping the program.'
    Assert ($app.WaitForExit(5000) -and $app.ExitCode -eq 0) 'The locked non-ADB program was stopped.'
    Assert ((Get-FileHash -LiteralPath (Join-Path $target 'MirrorLink.exe')).Hash -eq (Get-FileHash -LiteralPath $CoreTests).Hash) 'A locked program was overwritten.'
    Write-Output 'PASS a non-ADB lock fails before any replacement and leaves the process running'
    Write-Output 'ALL 3 DEPLOYMENT SCENARIOS PASSED'
} finally {
    foreach ($process in $processes) {
        if (!$process.HasExited) { Stop-Process -InputObject $process -Force; $process.WaitForExit(5000) | Out-Null }
    }
    $resolved = [IO.Path]::GetFullPath($qaRoot)
    $allowed = [IO.Path]::GetFullPath($qaBase).TrimEnd('\') + '\'
    if (!$resolved.StartsWith($allowed, [StringComparison]::OrdinalIgnoreCase)) { throw 'Refusing cleanup outside the QA directory.' }
    if (Test-Path -LiteralPath $resolved) { Remove-Item -LiteralPath $resolved -Recurse -Force }
}
